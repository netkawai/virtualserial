param(
    [string]$EchoPort = '',
    [string]$TestPort = '',
    [int]$Baud = 115200,
    [int]$Data = 8,
    [string]$Parity = 'N',
    [string]$Stop = '1',
    [string]$Flow = 'none',
    [int]$Repeat = 3,
    [int]$TimeoutMs = 3000,
    [int]$Seconds = 15,
    [string]$ToolsDir = ''
)

# Runs the pair test without admin:
#   - starts serial_echo.exe on the QEMU/echo end (Side 0) in the background,
#   - runs serial_ascii_test.exe on the test end (Side 1): sends 0x20..0x7E
#     and verifies the echoed bytes match,
#   - stops the echo process.
#
# Ports default to Side0Com / Side1Com from build\pair.txt (written by
# install-pair.ps1 / configure-pair.ps1).

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$buildDir = Join-Path $root 'build'

if ($ToolsDir -eq '') { $ToolsDir = Join-Path $buildDir 'tools' }

if ($EchoPort -eq '' -or $TestPort -eq '') {
    $pairFile = Join-Path $buildDir 'pair.txt'
    if (Test-Path $pairFile) {
        $map = @{}
        Get-Content $pairFile | ForEach-Object {
            if ($_ -match '^([^=]+)=(.*)$') { $map[$Matches[1]] = $Matches[2] }
        }
        if ($EchoPort -eq '' -and $map.ContainsKey('Side0Com')) { $EchoPort = $map['Side0Com'] }
        if ($TestPort -eq '' -and $map.ContainsKey('Side1Com')) { $TestPort = $map['Side1Com'] }
    }
}
if ($EchoPort -eq '' -or $TestPort -eq '') {
    Write-Host "Ports not specified and build\pair.txt not found. Use -EchoPort COMx -TestPort COMy."
    exit 2
}

$echoExe = Join-Path $ToolsDir 'serial_echo.exe'
$testExe = Join-Path $ToolsDir 'serial_ascii_test.exe'
foreach ($f in @($echoExe, $testExe)) {
    if (-not (Test-Path $f)) { throw "Missing tool: $f (run scripts\build.ps1 first)" }
}

$common = @('--baud', "$Baud", '--data', "$Data", '--parity', "$Parity", '--stop', "$Stop", '--flow', "$Flow")

Write-Host ("Echo port (Side 0): {0}   Test port (Side 1): {1}" -f $EchoPort, $TestPort)
Write-Host ("Settings: baud={0} data={1} parity={2} stop={3} flow={4}" -f $Baud, $Data, $Parity, $Stop, $Flow)

$echoOut = Join-Path $buildDir 'serial_echo.out'
$echoErr = Join-Path $buildDir 'serial_echo.err'
$echoArgs = @($EchoPort, '--quiet', '--seconds', "$Seconds") + $common

$echo = Start-Process -FilePath $echoExe -ArgumentList $echoArgs -PassThru -WindowStyle Hidden `
    -RedirectStandardOutput $echoOut -RedirectStandardError $echoErr
Start-Sleep -Milliseconds 800

if ($echo.HasExited) {
    Write-Host "serial_echo exited early (code $($echo.ExitCode)):"
    if (Test-Path $echoOut) { Get-Content $echoOut }
    if (Test-Path $echoErr) { Get-Content $echoErr }
    exit 1
}

$testArgs = @($TestPort) + $common + @('--repeat', "$Repeat", '--timeout', "$TimeoutMs")
& $testExe @testArgs
$testExit = $LASTEXITCODE

if (-not $echo.HasExited) {
    try { $echo.WaitForExit(2000) | Out-Null } catch { }
}
if (-not $echo.HasExited) {
    Stop-Process -Id $echo.Id -Force -ErrorAction SilentlyContinue
}

if (Test-Path $echoErr) {
    $errText = Get-Content $echoErr -ErrorAction SilentlyContinue
    if ($errText) { Write-Host "serial_echo stderr:"; $errText | ForEach-Object { Write-Host "  $_" } }
}

Write-Host ("serial_ascii_test exit code: {0}" -f $testExit)
if ($testExit -eq 0) { Write-Host "PAIR_TEST_PASS" } else { Write-Host "PAIR_TEST_FAIL" }
exit $testExit
