param(
    [string]$PairName = 'cable0',
    [string]$PackageDir = '',
    [string]$CertPath = '',
    [string]$ToolchainRoot = 'C:\Users\kawai\tools\BuildTools',
    [switch]$Elevated
)

# Installs the virtual null-modem driver pair:
#   1. trusts the self-signed signing certificate (LocalMachine Root +
#      TrustedPublisher),
#   2. creates two root-enumerated devices (devcon install twice),
#   3. assigns PairName and PairSide 0/1 (in each device's Device Parameters
#      key), restarts both devices,
#   4. reports the COM port mapping and writes build\pair.txt.
#
# Run from a normal shell; it re-launches itself elevated (UAC prompt).

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$buildDir = Join-Path $root 'build'
$logPath = Join-Path $buildDir 'install.log'

if ($PackageDir -eq '') { $PackageDir = Join-Path $buildDir 'package' }
if ($CertPath -eq '') { $CertPath = Join-Path $buildDir 'certs\VirtualSerial2Dev.cer' }

$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator)

if (-not $isAdmin -and -not $Elevated) {
    New-Item -ItemType Directory -Force -Path $buildDir | Out-Null
    if (Test-Path $logPath) { Remove-Item $logPath -Force -ErrorAction SilentlyContinue }

    $argList = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', ('"' + $PSCommandPath + '"'), '-Elevated',
                 '-PairName', ('"' + $PairName + '"'),
                 '-PackageDir', ('"' + $PackageDir + '"'),
                 '-CertPath', ('"' + $CertPath + '"'),
                 '-ToolchainRoot', ('"' + $ToolchainRoot + '"'))

    Write-Host "Requesting administrator elevation (UAC prompt)..."
    try {
        $proc = Start-Process -FilePath 'powershell.exe' -Verb RunAs -ArgumentList $argList -Wait -PassThru
    }
    catch {
        Write-Host "Elevation was cancelled or failed: $($_.Exception.Message)"
        exit 1
    }
    if (Test-Path $logPath) {
        Get-Content $logPath
    }
    else {
        Write-Host "No install log produced."
    }
    exit $proc.ExitCode
}

# ---------------- elevated part ----------------

Start-Transcript -Path $logPath -Force | Out-Null

function Get-VSerialInstances {
    $roots = @(
        'HKLM:\SYSTEM\CurrentControlSet\Enum\ROOT\PORTS',
        'HKLM:\SYSTEM\CurrentControlSet\Enum\UMDF\VirtualSerial2um'
    )
    $result = @()
    foreach ($rootKey in $roots) {
        if (-not (Test-Path $rootKey)) { continue }
        Get-ChildItem $rootKey -ErrorAction SilentlyContinue | ForEach-Object {
            $props = Get-ItemProperty -Path $_.PSPath -ErrorAction SilentlyContinue
            if (@($props.HardwareID) -notcontains 'UMDF\VirtualSerial2um') { return }
            $instanceId = ($_.Name -replace '^HKEY_LOCAL_MACHINE\\SYSTEM\\CurrentControlSet\\Enum\\', '')
            $dpPath = Join-Path $_.PSPath 'Device Parameters'
            $dp = $null
            if (Test-Path $dpPath) { $dp = Get-ItemProperty -Path $dpPath -ErrorAction SilentlyContinue }
            $com = ''
            if ($dp -and $dp.PortName) { $com = ([string]$dp.PortName).TrimEnd(':') }
            $result += [pscustomobject]@{
                InstanceId    = $instanceId
                ComPort       = $com
                PairName      = $(if ($dp) { $dp.PairName } else { $null })
                PairSide      = $(if ($dp) { $dp.PairSide } else { $null })
                LinkRetryMs   = $(if ($dp) { $dp.LinkRetryMs } else { $null })
                RegPath       = $_.PSPath
                DevParamsPath = $dpPath
            }
        }
    }
    return @($result | Sort-Object InstanceId)
}

function Restart-Device([string]$InstanceId, [string]$DevCon) {
    & $DevCon restart "@$InstanceId" 2>&1 | ForEach-Object { Write-Host $_ }
    if ($LASTEXITCODE -ne 0) {
        Write-Host "devcon restart failed ($LASTEXITCODE); trying pnputil..."
        & pnputil.exe /restart-device "$InstanceId" 2>&1 | ForEach-Object { Write-Host $_ }
    }
}

function Remove-DeviceInstance([string]$InstanceId, [string]$DevCon) {
    Write-Host "Removing extra device instance $InstanceId ..."
    & pnputil.exe /remove-device "$InstanceId" 2>&1 | ForEach-Object { Write-Host $_ }
    if ($LASTEXITCODE -ne 0) {
        & $DevCon remove "@$InstanceId" 2>&1 | ForEach-Object { Write-Host $_ }
    }
}

try {
    Write-Host "=== Virtual Serial Null-Modem install ==="
    Write-Host "Package : $PackageDir"
    Write-Host "Cert    : $CertPath"

    $inf = Join-Path $PackageDir 'virtualserial2um.inf'
    $dll = Join-Path $PackageDir 'VirtualSerial2um.dll'
    $cat = Join-Path $PackageDir 'wudf.cat'
    foreach ($f in @($inf, $dll, $cat, $CertPath)) {
        if (-not (Test-Path $f)) { throw "Missing file: $f (run scripts\build.ps1 first)" }
    }

    $devcon = Join-Path $ToolchainRoot 'Windows Kits\10\Tools\10.0.26100.0\x64\devcon.exe'
    if (-not (Test-Path $devcon)) { throw "devcon.exe not found: $devcon" }

    #
    # 1. Trust the self-signed code-signing certificate.
    #
    Write-Host ""
    Write-Host "[1/4] Trusting certificate in LocalMachine Root and TrustedPublisher..."
    & certutil.exe -addstore -f Root $CertPath 2>&1 | ForEach-Object { Write-Host $_ }
    & certutil.exe -addstore -f TrustedPublisher $CertPath 2>&1 | ForEach-Object { Write-Host $_ }

    #
    # 2. Create two device instances (trim extras if a previous run left more).
    #
    Write-Host ""
    Write-Host "[2/4] Preparing two device instances (hardware ID UMDF\VirtualSerial2um)..."
    $instances = Get-VSerialInstances
    Write-Host ("Existing instances: {0}" -f $instances.Count)

    if ($instances.Count -gt 2) {
        foreach ($extra in @($instances | Select-Object -Skip 2)) {
            Remove-DeviceInstance -InstanceId $extra.InstanceId -DevCon $devcon
        }
        Start-Sleep -Milliseconds 800
        $instances = Get-VSerialInstances
    }

    $attempts = 0
    while ($instances.Count -lt 2 -and $attempts -lt 3) {
        $attempts++
        Write-Host "devcon install attempt $attempts..."
        & $devcon install $inf 'UMDF\VirtualSerial2um' 2>&1 | ForEach-Object { Write-Host $_ }
        Start-Sleep -Milliseconds 800
        $instances = Get-VSerialInstances
    }

    if ($instances.Count -lt 2) {
        throw "Failed to create two device instances (found $($instances.Count))."
    }
    if ($instances.Count -gt 2) {
        Write-Host "WARNING: still found $($instances.Count) instances; using the first two."
        $instances = @($instances[0], $instances[1])
    }

    #
    # Update the driver package on the existing devices if they are already
    # installed (so re-running install-pair.ps1 after a rebuild updates the
    # loaded driver).
    #
    Write-Host "Updating driver package on existing devices (devcon update)..."
    & $devcon update $inf 'UMDF\VirtualSerial2um' 2>&1 | ForEach-Object { Write-Host $_ }
    Start-Sleep -Milliseconds 500

    #
    # 3. Assign PairName / PairSide and restart.
    #
    Write-Host ""
    Write-Host "[3/4] Assigning PairName='$PairName' (side 0 = QEMU/echo end, side 1 = test end)..."
    for ($i = 0; $i -lt 2; $i++) {
        $dpPath = $instances[$i].DevParamsPath
        if (-not (Test-Path $dpPath)) { New-Item -Path $dpPath -Force | Out-Null }
        New-ItemProperty -Path $dpPath -Name 'PairName' -Value $PairName -PropertyType String -Force | Out-Null
        New-ItemProperty -Path $dpPath -Name 'PairSide' -Value $i -PropertyType DWord -Force | Out-Null
        Write-Host ("  {0}: PairName={1} PairSide={2}" -f $instances[$i].InstanceId, $PairName, $i)
    }

    foreach ($instance in $instances) {
        Restart-Device -InstanceId $instance.InstanceId -DevCon $devcon
    }

    Start-Sleep -Seconds 2

    #
    # 4. Report COM port mapping.
    #
    Write-Host ""
    Write-Host "[4/4] Result:"
    $instances = Get-VSerialInstances
    $lines = @("PairName=$PairName")
    foreach ($instance in $instances) {
        $pSide = $instance.PairSide
        if ($null -eq $pSide) { $pSide = 0 }
        $role = if ($pSide -eq 0) { 'QEMU/echo end' } else { 'test/ptx end' }
        Write-Host ("  Side {0} ({1}): {2}  [{3}]" -f $pSide, $role, $instance.ComPort, $instance.InstanceId)
        $lines += ("Side{0}Instance={1}" -f $pSide, $instance.InstanceId)
        $lines += ("Side{0}Com={1}" -f $pSide, $instance.ComPort)
    }
    Write-Host ""
    Write-Host "SERIALCOMM entries:"
    if (Test-Path 'HKLM:\HARDWARE\DEVICEMAP\SERIALCOMM') {
        (Get-ItemProperty 'HKLM:\HARDWARE\DEVICEMAP\SERIALCOMM').PSObject.Properties |
            Where-Object { $_.Name -notmatch '^PS' } |
            ForEach-Object { Write-Host ("  {0} = {1}" -f $_.Name, $_.Value) }
    }

    Set-Content -Path (Join-Path $buildDir 'pair.txt') -Value $lines -Encoding ASCII
    Write-Host ""
    Write-Host "Pair mapping written to $(Join-Path $buildDir 'pair.txt')"
    Write-Host "INSTALL_OK"
    $global:LASTEXITCODE = 0
}
catch {
    Write-Host "INSTALL_FAILED: $($_.Exception.Message)"
    $global:LASTEXITCODE = 1
}
finally {
    Stop-Transcript | Out-Null
}

exit $LASTEXITCODE
