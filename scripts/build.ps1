param(
    [ValidateSet('Release', 'Debug')]
    [string]$Configuration = 'Release',
    [string]$ToolchainRoot = 'C:\Users\kawai\tools\BuildTools',
    [string]$DriverVersion = '1.0.0.1',
    [switch]$NoSign
)

# Builds the virtual null-modem UMDF 2 driver + test tools using the
# portable MSVC/Windows SDK/WDK toolchain (no admin required), then stamps
# the INF, generates the catalog and signs both with a self-signed cert in
# the current user's certificate store.

$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
$kits = Join-Path $ToolchainRoot 'Windows Kits\10'
$devcmd = Join-Path $ToolchainRoot 'devcmd.bat'

if (-not (Test-Path $devcmd)) {
    throw "Toolchain not found: $devcmd"
}
if (-not (Test-Path (Join-Path $kits 'Include\wdf\umdf\2.15\wdf.h'))) {
    throw "WDK UMDF headers not found under $kits"
}

$build = Join-Path $root 'build'
$obj = Join-Path $build 'obj'
$pkg = Join-Path $build 'package'
$toolsDir = Join-Path $build 'tools'
$certsDir = Join-Path $build 'certs'

foreach ($dir in @($build, $obj, $pkg, $toolsDir, $certsDir)) {
    New-Item -ItemType Directory -Force -Path $dir | Out-Null
}

# Clean old package/obj contents (keep tools dir until rebuilt).
Get-ChildItem $obj -File -ErrorAction SilentlyContinue | Remove-Item -Force
Get-ChildItem $pkg -File -ErrorAction SilentlyContinue | Remove-Item -Force

$optFlags = if ($Configuration -eq 'Debug') { '/Od /Zi /DDBG=1' } else { '/O2' }
$linkDebug = if ($Configuration -eq 'Debug') { '/DEBUG' } else { '' }

$cmd = @"
@echo off
setlocal
call "$devcmd"
if errorlevel 1 exit /b 1
set "KITS=$kits"
set "ROOT=$root"
set "OBJ=$obj"
set "TOOLS=$toolsDir"

cl /nologo /c /W4 /GS /guard:cf /wd4324 $optFlags ^
  /DWIN32_LEAN_AND_MEAN=1 /DUMDF_VERSION_MAJOR=2 /DUMDF_VERSION_MINOR=15 ^
  /DUMDF_USING_NTSTATUS /D_UNICODE /DUNICODE ^
  /D_WIN32_WINNT=0x0A00 /DWINVER=0x0A00 /DWINNT=1 /DNTDDI_VERSION=0xA00000C ^
  /I"%KITS%\Include\wdf\umdf\2.15" ^
  /Fo"%OBJ%\\" ^
  "%ROOT%\driver\driver.c" "%ROOT%\driver\device.c" "%ROOT%\driver\queue.c" ^
  "%ROOT%\driver\ringbuffer.c" "%ROOT%\driver\link.c"
if errorlevel 1 exit /b 1

rc /nologo /DUNICODE /D_UNICODE /I"%KITS%\Include\10.0.26100.0\shared" ^
  /fo "%OBJ%\virtualserial2um.res" "%ROOT%\driver\ComPort\virtualserial2um.rc"
if errorlevel 1 exit /b 1

link /nologo /DLL /SUBSYSTEM:WINDOWS /GUARD:CF /DYNAMICBASE /NXCOMPAT /HIGHENTROPYVA $linkDebug ^
  /OUT:"%OBJ%\VirtualSerial2um.dll" ^
  /LIBPATH:"%KITS%\Lib\wdf\umdf\x64\2.15" ^
  /LIBPATH:"%KITS%\Lib\10.0.26100.0\um\x64" ^
  /LIBPATH:"%KITS%\Lib\10.0.26100.0\ucrt\x64" ^
  "%OBJ%\driver.obj" "%OBJ%\device.obj" "%OBJ%\queue.obj" ^
  "%OBJ%\ringbuffer.obj" "%OBJ%\link.obj" "%OBJ%\virtualserial2um.res" ^
  WdfDriverStubUm.lib ntdll.lib mincore.lib advapi32.lib
if errorlevel 1 exit /b 1

cl /nologo /W4 $optFlags /DWIN32_LEAN_AND_MEAN=1 /D_UNICODE /DUNICODE ^
  /D_WIN32_WINNT=0x0A00 /DWINVER=0x0A00 ^
  "%ROOT%\tests\serial_echo.c" /Fe"%TOOLS%\serial_echo.exe" /Fo"%OBJ%\serial_echo.obj"
if errorlevel 1 exit /b 1

cl /nologo /W4 $optFlags /DWIN32_LEAN_AND_MEAN=1 /D_UNICODE /DUNICODE ^
  /D_WIN32_WINNT=0x0A00 /DWINVER=0x0A00 ^
  "%ROOT%\tests\serial_ascii_test.c" /Fe"%TOOLS%\serial_ascii_test.exe" /Fo"%OBJ%\serial_ascii_test.obj"
if errorlevel 1 exit /b 1

cl /nologo /W4 $optFlags /DWIN32_LEAN_AND_MEAN=1 /D_UNICODE /DUNICODE ^
  /D_WIN32_WINNT=0x0A00 /DWINVER=0x0A00 /I"%ROOT%\driver" ^
  "%ROOT%\tests\link_test.c" "%ROOT%\driver\link.c" ^
  /Fe"%TOOLS%\link_test.exe" /Fo"%OBJ%\\" advapi32.lib
if errorlevel 1 exit /b 1

echo BUILD_OK
"@

$cmdFile = Join-Path $build 'run-build.cmd'
Set-Content -Path $cmdFile -Value $cmd -Encoding ASCII

Write-Host "Building driver and tools..."
& cmd.exe /c "`"$cmdFile`""
if ($LASTEXITCODE -ne 0) {
    throw "Build failed (exit code $LASTEXITCODE)"
}

# ---- Package: DLL + stamped INF + catalog ----
$dllSrc = Join-Path $obj 'VirtualSerial2um.dll'
Copy-Item $dllSrc (Join-Path $pkg 'VirtualSerial2um.dll') -Force
Copy-Item (Join-Path $root 'driver\ComPort\virtualserial2um.inx') (Join-Path $pkg 'virtualserial2um.inf') -Force

$stampinf = Join-Path $kits 'bin\10.0.26100.0\x64\stampinf.exe'
$inf2cat = Join-Path $kits 'bin\10.0.26100.0\x86\Inf2Cat.exe'
$signtool = Join-Path $kits 'bin\10.0.26100.0\x64\signtool.exe'

& $stampinf -f (Join-Path $pkg 'virtualserial2um.inf') -a amd64 -v $DriverVersion -d '*' -u 2.15.0
if ($LASTEXITCODE -ne 0) { throw "stampinf failed ($LASTEXITCODE)" }

& $inf2cat /driver:$pkg /os:10_X64,10_GE_X64
if ($LASTEXITCODE -ne 0) { throw "Inf2Cat failed ($LASTEXITCODE)" }

if (-not $NoSign) {
    $subject = 'CN=VirtualSerial2 Dev Signing'
    $cert = Get-ChildItem Cert:\CurrentUser\My |
        Where-Object { $_.Subject -eq $subject -and $_.HasPrivateKey -and $_.NotAfter -gt (Get-Date) } |
        Sort-Object NotAfter -Descending |
        Select-Object -First 1

    if (-not $cert) {
        Write-Host "Creating self-signed code-signing certificate ($subject)..."
        $cert = New-SelfSignedCertificate -Type CodeSigningCert -Subject $subject `
            -CertStoreLocation Cert:\CurrentUser\My -KeyUsage DigitalSignature `
            -KeyExportPolicy Exportable -NotAfter (Get-Date).AddYears(3) `
            -TextExtension @('2.5.29.37={text}1.3.6.1.5.5.7.3.3')
    }

    $cerPath = Join-Path $certsDir 'VirtualSerial2Dev.cer'
    Export-Certificate -Cert $cert -FilePath $cerPath -Force | Out-Null
    Set-Content -Path (Join-Path $certsDir 'thumbprint.txt') -Value $cert.Thumbprint -Encoding ASCII
    Write-Host "Signing certificate: $($cert.Subject) [$($cert.Thumbprint)]"

    & $signtool sign /fd sha256 /sha1 $cert.Thumbprint /d "Virtual Serial Null-Modem (UMDF 2)" (Join-Path $pkg 'wudf.cat')
    if ($LASTEXITCODE -ne 0) { throw "signtool (catalog) failed ($LASTEXITCODE)" }
    & $signtool sign /fd sha256 /sha1 $cert.Thumbprint /d "Virtual Serial Null-Modem (UMDF 2)" (Join-Path $pkg 'VirtualSerial2um.dll')
    if ($LASTEXITCODE -ne 0) { throw "signtool (dll) failed ($LASTEXITCODE)" }
}

Write-Host ""
Write-Host "Build complete ($Configuration)."
Write-Host "  Package : $pkg"
Write-Host "  Tools   : $toolsDir"
Write-Host "  Certs   : $certsDir"
Get-ChildItem $pkg | ForEach-Object { Write-Host ("    {0} ({1} bytes)" -f $_.Name, $_.Length) }
Get-ChildItem $toolsDir -Filter '*.exe' | ForEach-Object { Write-Host ("    {0} ({1} bytes)" -f $_.Name, $_.Length) }
