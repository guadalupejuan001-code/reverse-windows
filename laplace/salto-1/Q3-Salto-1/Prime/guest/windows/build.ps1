param(
    [string]$OutDir = "$PSScriptRoot\out",
    [switch]$TestSignWddm,
    [switch]$TestSignDrivers,
    [switch]$DisplayDmaPresent,
    [switch]$ValidateDisplayVariants
)

$ErrorActionPreference = "Stop"
Set-StrictMode -Version Latest
$version = '10.0.26100.2454'
$compiler = (Get-Command cl.exe -ErrorAction Stop).Source
$linker = (Get-Command link.exe -ErrorAction Stop).Source
$scene = Join-Path $PSScriptRoot 'gpu_scene.cpp'
$transport = Join-Path $PSScriptRoot 'gpu_transport.c'
$include = Join-Path $PSScriptRoot '..\..\src'
$out = (New-Item -ItemType Directory -Path $OutDir -Force).FullName
$testSign = $TestSignWddm -or $TestSignDrivers

foreach ($name in @('Install-PrimeGpu.ps1', 'Verify-PrimeGpu.ps1', 'validate-display.ps1')) {
    $tokens = $null
    $parseErrors = $null
    [System.Management.Automation.Language.Parser]::ParseFile((Join-Path $PSScriptRoot $name),
        [ref]$tokens, [ref]$parseErrors) | Out-Null
    if ($parseErrors.Count) { throw "PowerShell syntax errors in ${name}: $($parseErrors -join '; ')" }
}

function Invoke-Checked([string]$Program, [string[]]$Arguments) {
    & $Program @Arguments
    if ($LASTEXITCODE -ne 0) {
        throw "$Program exited with $LASTEXITCODE"
    }
}

# Bootstraps headers and kernel import libraries from Microsoft's pinned package.
# The ordinary Windows SDK and MSVC are selected by the x64 developer prompt.
$pkgs = Join-Path $out 'packages'
Invoke-Checked 'nuget.exe' @('install', 'Microsoft.Windows.WDK.x64', '-Version', $version,
    '-DependencyVersion', 'Lowest', '-OutputDirectory', $pkgs, '-NonInteractive', '-DirectDownload',
    '-Source', 'https://api.nuget.org/v3/index.json')
$wdk = Join-Path $pkgs "Microsoft.Windows.WDK.x64.$version"
$header = Get-ChildItem -Path $wdk -Recurse -Filter 'ntddk.h' |
    Where-Object { $_.Directory.Name -eq 'km' } | Select-Object -First 1
$lib = Get-ChildItem -Path $wdk -Recurse -Filter 'ntoskrnl.lib' |
    Where-Object { $_.Directory.Name -eq 'x64' } | Select-Object -First 1
if (!$header -or !$lib) { throw 'Pinned WDK kernel headers/libraries missing' }
$shared = Join-Path $header.Directory.Parent.FullName 'shared'
$sdkUm = Join-Path (Join-Path $env:WindowsSdkDir 'Include') (Join-Path $env:WindowsSDKVersion.TrimEnd('\') 'um')
$wdkUm = Join-Path $header.Directory.Parent.FullName 'um'
$graphicsInclude = @("/I$sdkUm", "/I$wdkUm", "/I$shared", "/I$($header.Directory.FullName)")

$infTool = Get-ChildItem -Path $wdk -Recurse -Filter 'Inf2Cat.exe' |
    Where-Object { $_.Directory.Name -in @('x86', 'x64') } | Select-Object -First 1
if (!$infTool) {
    $infTool = Get-ChildItem -Path (Join-Path $env:WindowsSdkDir 'bin') -Recurse -Filter 'Inf2Cat.exe' |
        Where-Object { $_.Directory.Name -in @('x86', 'x64') } | Select-Object -First 1
}
if (!$infTool) { throw 'Inf2Cat.exe is required to generate the package catalogs' }

function New-DriverPackage([string]$Name, [string[]]$Files, [string]$Catalog) {
    $path = Join-Path $out $Name
    # This directory consists exclusively of generated build outputs. Stale
    # signatures or helpers from another build must not enter a fresh catalog.
    if (Test-Path -LiteralPath $path) { Remove-Item -LiteralPath $path -Recurse -Force }
    $folder = (New-Item -Path $path -ItemType Directory -Force).FullName
    foreach ($file in $Files) { Copy-Item $file $folder -Force }
    Invoke-Checked $infTool.FullName @("/driver:$folder", '/os:10_X64', '/uselocaltime')
    if (!(Test-Path (Join-Path $folder $Catalog))) { throw "Missing catalog $Catalog" }
}

$obj = Join-Path $out 'gpu_transport.obj'
$driver = Join-Path $out 'ReversePrimeGpu.sys'
Invoke-Checked $compiler @('/nologo','/c','/TC','/std:c17','/W4','/O2','/GS','/kernel',
    '/D_AMD64_', '/DAMD64', '/D_WIN64', '/DNTDDI_VERSION=0x0A000000', '/D_WIN32_WINNT=0x0A00',
    "/I$($header.Directory.FullName)", "/I$shared", "/I$include", "/Fo$obj", $transport)
Invoke-Checked $linker @('/nologo','/driver','/subsystem:native','/machine:x64','/entry:GsDriverEntry',
    '/nodefaultlib','/incremental:no','/dynamicbase','/nxcompat','/integritycheck',
    "/out:$driver", "/libpath:$($lib.Directory.FullName)", $obj,
    'ntoskrnl.lib','hal.lib','wdmsec.lib','BufferOverflowFastFailK.lib')
Invoke-Checked $compiler (@('/nologo','/std:c++17','/EHsc','/W4','/O2','/MT',
    "/Fo$(Join-Path $out 'gpu_scene.obj')","/Fe$(Join-Path $out 'prime_gpu_scene.exe')",
    $scene,'dxgi.lib','d3d11.lib','d3dcompiler.lib','gdi32.lib','user32.lib') + $graphicsInclude)
Invoke-Checked (Join-Path $out 'prime_gpu_scene.exe') @('--reference')

# The render miniport and UMD are separate from the private command transport.
$miniport = Join-Path $PSScriptRoot 'prime_render_kmd.c'
$miniportObj = Join-Path $out 'prime_render_kmd.obj'
$miniportSys = Join-Path $out 'ReversePrimeRender.sys'
Invoke-Checked $compiler @('/nologo','/c','/TC','/std:c17','/W4','/O2','/GS','/kernel',
    '/D_AMD64_', '/DAMD64', '/D_WIN64', '/DNTDDI_VERSION=0x0A000000', '/D_WIN32_WINNT=0x0A00',
    '/DDXGKDDI_INTERFACE_VERSION=DXGKDDI_INTERFACE_VERSION_WDDM1_3',
    "/I$($header.Directory.FullName)", "/I$shared", "/Fo$miniportObj", $miniport)
Invoke-Checked $linker @('/nologo','/driver','/subsystem:native','/machine:x64','/entry:GsDriverEntry',
    '/nodefaultlib','/incremental:no','/dynamicbase','/nxcompat','/integritycheck',
    "/out:$miniportSys", "/libpath:$($lib.Directory.FullName)", $miniportObj,
    'ntoskrnl.lib','hal.lib','displib.lib','BufferOverflowFastFailK.lib')

$display = Join-Path $PSScriptRoot 'prime_display_kmd.c'
$displaySys = Join-Path $out 'ReversePrimeDisplay.sys'
function Build-DisplayDriver([bool]$UseDma, [string]$Directory) {
    $destination = (New-Item -ItemType Directory -Path $Directory -Force).FullName
    $obj = Join-Path $destination 'prime_display_kmd.obj'
    $sys = Join-Path $destination 'ReversePrimeDisplay.sys'
    $define = if ($UseDma) { '/DPRIME_DISPLAY_DMA_PRESENT=1' } else { '/DPRIME_DISPLAY_DMA_PRESENT=0' }
    # Treat incompatible DDI/argument pointer signatures as errors in either
    # variant. Both variants use exactly this compile/link invocation.
    Invoke-Checked $compiler @('/nologo','/c','/TC','/std:c17','/W4','/O2','/GS','/kernel',
        '/we4028','/we4047','/we4133',
        '/D_AMD64_', '/DAMD64', '/D_WIN64', '/DNTDDI_VERSION=0x0A000000', '/D_WIN32_WINNT=0x0A00',
        '/DDXGKDDI_INTERFACE_VERSION=DXGKDDI_INTERFACE_VERSION_WDDM1_3', $define,
        "/I$($header.Directory.FullName)", "/I$shared", "/I$include", "/Fo$obj", $display)
    Invoke-Checked $linker @('/nologo','/driver','/subsystem:native','/machine:x64','/entry:GsDriverEntry',
        '/nodefaultlib','/incremental:no','/dynamicbase','/nxcompat','/integritycheck',
        "/out:$sys", "/libpath:$($lib.Directory.FullName)", $obj,
        'ntoskrnl.lib','hal.lib','displib.lib','BufferOverflowFastFailK.lib')
}
Build-DisplayDriver ([bool]$DisplayDmaPresent) $out

if ($ValidateDisplayVariants) {
    $dumpbin = (Get-Command dumpbin.exe -ErrorAction Stop).Source
    $variants = @()
    foreach ($dma in @($false, $true)) {
        $name = if ($dma) { 'dma' } else { 'bar' }
        $directory = Join-Path (Join-Path $out 'display-variants') $name
        Build-DisplayDriver $dma $directory
        $sys = Join-Path $directory 'ReversePrimeDisplay.sys'
        $pe = [IO.File]::ReadAllBytes($sys)
        if ($pe.Length -lt 64 -or [BitConverter]::ToUInt16($pe, 0) -ne 0x5A4D) { throw 'Display driver is not PE' }
        $offset = [BitConverter]::ToUInt32($pe, 0x3C)
        if ([uint64]$offset + 94 -gt $pe.Length -or [BitConverter]::ToUInt32($pe, $offset) -ne 0x00004550 -or
            [BitConverter]::ToUInt16($pe, $offset + 4) -ne 0x8664 -or
            [BitConverter]::ToUInt16($pe, $offset + 24) -ne 0x020B -or
            [BitConverter]::ToUInt16($pe, $offset + 92) -ne 1) {
            throw "Display variant $name is not an x64 native PE32+ driver"
        }
        $imports = (& $dumpbin '/nologo' '/imports' $sys) -join "`n"
        if ($LASTEXITCODE -ne 0) { throw "dumpbin imports failed for $name" }
        $imports | Set-Content -LiteralPath (Join-Path $directory 'imports.txt') -Encoding UTF8
        $dmaImports = @('IoAllocateMdl', 'MmBuildMdlForNonPagedPool',
            'MmAllocateContiguousMemorySpecifyCache', 'MmFreeContiguousMemory')
        foreach ($symbol in $dmaImports) {
            if (($imports -match "\b$symbol\b") -ne $dma) {
                throw "Display variant $name has unexpected presence of DMA import $symbol"
            }
        }
        $variants += [ordered]@{
            variant = $name
            prime_display_dma_present = [int]$dma
            path = "display-variants/$name/ReversePrimeDisplay.sys"
            sha256 = (Get-FileHash -LiteralPath $sys -Algorithm SHA256).Hash
            machine = 'x64'
            subsystem = 'native'
            dma_imports_present = $dma
            compiled = $true
            linked = $true
            guest_runtime_validated = $false
        }
    }
    $sourceFiles = @('prime_display_kmd.c', 'prime_display_modes.h', 'prime_display_blit.h',
        'prime_display_dma.h', 'gpu_pci_registers.h', '../../src/c08_gpu_protocol.h', '../../src/c08_present_dma.h')
    $sourceHashes = @($sourceFiles | ForEach-Object {
        [ordered]@{ path = $_; sha256 = (Get-FileHash -LiteralPath (Join-Path $PSScriptRoot $_) -Algorithm SHA256).Hash }
    })
    [ordered]@{
        schema = 'reverse-prime-display-build-validation-v1'
        wdk_version = $version
        sdk_version = $env:WindowsSDKVersion.TrimEnd('\')
        compiler_version = (Get-Item $compiler).VersionInfo.FileVersion
        selected_dma_present = [bool]$DisplayDmaPresent
        source_files = $sourceHashes
        variants = $variants
        guest_runtime_validated = $false
    } | ConvertTo-Json -Depth 7 | Set-Content -LiteralPath (Join-Path $out 'display-build-validation.json') -Encoding UTF8
    Write-Output 'PRIME_DISPLAY_VARIANTS_COMPILE_PASS dma0=1 dma1=1 x64=1 import_check=1 guest_runtime=0'
}

$umd = Join-Path $PSScriptRoot 'prime_render_umd.cpp'
$umdDll = Join-Path $out 'ReversePrimeRenderUmd.dll'
Invoke-Checked $compiler (@('/nologo','/std:c++17','/EHsc','/W4','/O2','/MT','/LD',
    "/Fo$(Join-Path $out 'prime_render_umd.obj')","/Fe$umdDll",
    "/Fd$(Join-Path $out 'prime_render_umd.pdb')") + $graphicsInclude + @($umd))
$umdTest = Join-Path $PSScriptRoot 'prime_render_umd_test.cpp'
$umdTestExe = Join-Path $out 'prime_render_umd_test.exe'
Invoke-Checked $compiler (@('/nologo','/std:c++17','/EHsc','/W4','/O2','/MT',
    "/Fo$(Join-Path $out 'prime_render_umd_test.obj')","/Fe$umdTestExe", $umdTest, 'd3dcompiler.lib') + $graphicsInclude)
Invoke-Checked $umdTestExe @($umdDll)
$probe = Join-Path $PSScriptRoot 'prime_wddm_probe.cpp'
Invoke-Checked $compiler (@('/nologo','/std:c++17','/EHsc','/W4','/O2','/MT',
    "/Fo$(Join-Path $out 'prime_wddm_probe.obj')","/Fe$(Join-Path $out 'prime_wddm_probe.exe')",
    $probe, 'dxgi.lib', 'gdi32.lib') + $graphicsInclude)
$plans = @(
    @{ Profile = 'Render'; Folder = 'wddm-package'; Catalog = 'ReversePrimeRender.cat';
       Inf = 'ReversePrimeRender.inf'; Binaries = @($miniportSys, $umdDll) },
    @{ Profile = 'Display'; Folder = 'display-package'; Catalog = 'ReversePrimeDisplay.cat';
       Inf = 'ReversePrimeDisplay.inf'; Binaries = @($displaySys) },
    @{ Profile = 'Transport'; Folder = 'wdm-package'; Catalog = 'ReversePrimeGpu.cat';
       Inf = 'ReversePrimeGpu.inf'; Binaries = @($driver) }
)
$helpers = @('Install-PrimeGpu.ps1', 'Verify-PrimeGpu.ps1', 'README-GPU.md', 'PRESENT-RAM.md')
function Copy-GuestTools([string]$Folder) {
    foreach ($name in $helpers) { Copy-Item (Join-Path $PSScriptRoot $name) $Folder -Force }
    foreach ($name in @('prime_gpu_scene.exe', 'prime_wddm_probe.exe')) {
        Copy-Item (Join-Path $out $name) $Folder -Force
    }
}
if (!$testSign) {
    foreach ($plan in $plans) {
        New-DriverPackage $plan.Folder ($plan.Binaries + @((Join-Path $PSScriptRoot $plan.Inf))) $plan.Catalog
        Copy-GuestTools (Join-Path $out $plan.Folder)
    }
    Write-Output 'PRIME_GPU_UNSIGNED_BUILD: drivers compiled; use -TestSignDrivers to produce installable development packages.'
    return
}

$sdkBin = Join-Path (Join-Path $env:WindowsSdkDir 'bin') $env:WindowsSDKVersion.TrimEnd('\')
$signTool = Join-Path $sdkBin 'x64\signtool.exe'
if (!(Test-Path $signTool)) { throw 'The Windows SDK x64 SignTool is required for development driver packages' }
$certificateParams = @{
    Type = 'CodeSigningCert'
    Subject = 'CN=REVERSE PrimeVGC Development Test'
    CertStoreLocation = 'Cert:\CurrentUser\My'
    KeyAlgorithm = 'RSA'
    KeyLength = 2048
    HashAlgorithm = 'SHA256'
    KeyExportPolicy = 'NonExportable'
    NotAfter = (Get-Date).AddYears(1)
}
$cert = New-SelfSignedCertificate @certificateParams
$thumb = $cert.Thumbprint
$rootStore = 'Cert:\LocalMachine\Root'
$root = Join-Path $rootStore $thumb
$rootAdded = $false
try {
    $sign = @('sign', '/fd', 'SHA256', '/s', 'My', '/sha1', $thumb)
    Write-Output 'Signing the Prime GPU binaries for development'
    Invoke-Checked $signTool ($sign + @($miniportSys, $umdDll, $displaySys, $driver,
        (Join-Path $out 'prime_gpu_scene.exe'), (Join-Path $out 'prime_wddm_probe.exe')))
    # Generate the catalog after embedding signatures so it describes the
    # exact signed binaries that are actually shipped.
    $certPath = Join-Path $out 'PrimeVGC-Development-Test.cer'
    Export-Certificate -Cert $cert -FilePath $certPath | Out-Null
    # The per-user root store can display a Windows trust dialog on a headless runner.
    if (!(Test-Path $root)) {
        Import-Certificate -FilePath $certPath -CertStoreLocation $rootStore -Confirm:$false | Out-Null
        $rootAdded = $true
    }
    $sourceCommit = 'unavailable'
    if (Get-Command git.exe -ErrorAction SilentlyContinue) {
        $gitOutput = & git.exe -C $PSScriptRoot rev-parse HEAD
        if ($LASTEXITCODE -eq 0) { $sourceCommit = ([string]$gitOutput).Trim() }
    }
    foreach ($plan in $plans) {
        New-DriverPackage $plan.Folder ($plan.Binaries + @((Join-Path $PSScriptRoot $plan.Inf))) $plan.Catalog
        $folder = Join-Path $out $plan.Folder
        $catalog = Join-Path $folder $plan.Catalog
        Invoke-Checked $signTool ($sign + @($catalog))
        Copy-GuestTools $folder
        Copy-Item $certPath $folder -Force
        Write-Output "Verifying profile=$($plan.Profile) signed driver catalog members"
        Invoke-Checked $signTool @('verify', '/pa', $catalog)
        foreach ($binary in $plan.Binaries) {
            $member = Join-Path $folder ([IO.Path]::GetFileName($binary))
            Invoke-Checked $signTool @('verify', '/pa', $member)
            Invoke-Checked $signTool @('verify', '/pa', '/c', $catalog, $member)
        }
        Invoke-Checked $signTool @('verify', '/pa', '/c', $catalog, (Join-Path $folder $plan.Inf))
        $fileHashes = @(Get-ChildItem -LiteralPath $folder -File | Sort-Object Name | ForEach-Object {
            [ordered]@{ name = $_.Name; sha256 = (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash }
        })
        $manifest = [ordered]@{
            schema = 'reverse-prime-gpu-package-v1'
            profile = $plan.Profile
            hardware_id = 'PCI\VEN_1B36&DEV_C083'
            inf = $plan.Inf
            driver_catalog = $plan.Catalog
            test_signed = $true
            source_commit = $sourceCommit
            wdk_version = $version
            display_dma_present = [bool]($plan.Profile -eq 'Display' -and $DisplayDmaPresent)
            certificate_thumbprint = $thumb
            certificate_sha256 = (Get-FileHash -LiteralPath $certPath -Algorithm SHA256).Hash
            files = $fileHashes
        }
        $manifest | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $folder 'PrimeGpu-Package.json') -Encoding UTF8
        # This second catalog covers the complete distributable (including INF,
        # scripts and metadata), and can be checked without installing the WDK.
        $contents = Join-Path $folder 'PrimeGpu-Contents.cat'
        New-FileCatalog -Path $folder -CatalogFilePath $contents -CatalogVersion 2.0 | Out-Null
        Invoke-Checked $signTool ($sign + @($contents))
        Invoke-Checked $signTool @('verify', '/pa', $contents)
        $catalogResult = Test-FileCatalog -Path $folder -CatalogFilePath $contents -Detailed -FilesToSkip 'PrimeGpu-Contents.cat'
        if ($catalogResult.Status -ne 'Valid' -or $catalogResult.HashAlgorithm -ne 'SHA256') {
            throw "Complete package catalog validation failed: $($plan.Profile)"
        }
        Write-Output "PRIME_GPU_PACKAGE_SIGNATURE_PASS profile=$($plan.Profile) certificate=$thumb catalog_sha256=$((Get-FileHash -LiteralPath $catalog -Algorithm SHA256).Hash) contents_sha256=$((Get-FileHash -LiteralPath $contents -Algorithm SHA256).Hash)"
    }
    # Preserve the existing marker for callers which used -TestSignWddm.
    Write-Output 'PRIME_C08_WDDM_TEST_SIGNATURE_PASS catalog=1 sys=1 umd=1'
} finally {
    if ($rootAdded -and (Test-Path $root)) { Remove-Item $root }
    Remove-Item "Cert:\CurrentUser\My\$thumb"
}
