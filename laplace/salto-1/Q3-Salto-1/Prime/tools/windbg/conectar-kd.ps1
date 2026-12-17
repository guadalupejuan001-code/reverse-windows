[CmdletBinding()]
param([string]$Serial, [string]$Adb = "adb.exe")

$ErrorActionPreference = "Stop"
$bridge = Join-Path $PSScriptRoot "reverse-kd-pipe.exe"
if (!(Test-Path -LiteralPath $bridge)) {
    throw "Coloca reverse-kd-pipe.exe junto a este script. El ZIP incluye el puente para Windows x64."
}
$target = @()
if ($Serial) { $target = @("-s", $Serial) }
$serialText = & $Adb @target get-serialno
if ($LASTEXITCODE -ne 0 -or !$serialText -or "$serialText".Trim() -eq "unknown") {
    throw "Autoriza el telefono en ADB. Con varios dispositivos especifica -Serial."
}
$target = @("-s", "$serialText".Trim())
# tcp:0 asks adb to allocate a free port for this one forward.
$forwardPort = & $Adb @target forward tcp:0 localabstract:reverse_windows_kd_v79
if ($LASTEXITCODE -ne 0 -or "$forwardPort".Trim() -notmatch '^[1-9][0-9]{0,4}$') {
    throw "No se pudo crear el reenvio. Se requiere Android SDK Platform-Tools con tcp:0."
}
$port = [int]("$forwardPort".Trim())
if ($port -gt 65535) { throw "ADB devolvio un puerto invalido." }
try {
    Write-Host 'Abre WinDbg como administrador, con la misma cuenta:'
    Write-Host 'windbg -k com:pipe,port=\\.\pipe\ReverseWindowsKD,resets=0,reconnect'
    & $bridge "$port"
    if ($LASTEXITCODE -ne 0) { throw "El puente termino con codigo $LASTEXITCODE." }
} finally {
    & $Adb @target forward --remove "tcp:$port"
}
