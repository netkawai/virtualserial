param(
    [switch]$List,
    [string]$PairName = '',
    [string]$Side0Com = '',
    [string]$Side1Com = '',
    [int]$LinkRetryMs = -1,
    [string]$ToolchainRoot = 'C:\Users\kawai\tools\BuildTools',
    [switch]$Elevated
)

# Lists or changes the virtual null-modem pair configuration:
#   - PairName  (both instances must use the same name)
#   - which COM port is Side 0 (QEMU/echo end) and which is Side 1 (test end)
#   - LinkRetryMs (optional reconnect delay)
# Changes require administrator rights (registry + device restart), so the
# script re-launches itself elevated (UAC prompt) when needed.
#
# Examples:
#   .\configure-pair.ps1 -List
#   .\configure-pair.ps1 -PairName cable1
#   .\configure-pair.ps1 -Side0Com COM3 -Side1Com COM4

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$buildDir = Join-Path $root 'build'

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

function Normalize-Com([string]$Value) {
    if ($Value -eq '') { return '' }
    $v = $Value.Trim().ToUpperInvariant()
    if ($v -match '^\d+$') { return "COM$v" }
    return $v
}

function Show-Instances {
    $instances = Get-VSerialInstances
    if ($instances.Count -eq 0) {
        Write-Host "No VirtualSerial2 devices found (hardware ID UMDF\VirtualSerial2um)."
        return
    }
    Write-Host ("{0,-24} {1,-7} {2,-10} {3,-6} {4}" -f 'InstanceId', 'COM', 'PairName', 'Side', 'RetryMs')
    foreach ($inst in $instances) {
        Write-Host ("{0,-24} {1,-7} {2,-10} {3,-6} {4}" -f $inst.InstanceId, $inst.ComPort, $inst.PairName, $inst.PairSide, $inst.LinkRetryMs)
    }
}

if ($List) {
    Show-Instances
    exit 0
}

$hasChange = ($PairName -ne '' -or $Side0Com -ne '' -or $Side1Com -ne '' -or $LinkRetryMs -ge 0)
if (-not $hasChange) {
    Show-Instances
    Write-Host ""
    Write-Host "Usage: configure-pair.ps1 [-List] [-PairName NAME] [-Side0Com COMx] [-Side1Com COMy] [-LinkRetryMs N]"
    exit 0
}

$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator)

if (-not $isAdmin -and -not $Elevated) {
    New-Item -ItemType Directory -Force -Path $buildDir | Out-Null
    $logPath = Join-Path $buildDir 'configure.log'
    if (Test-Path $logPath) { Remove-Item $logPath -Force -ErrorAction SilentlyContinue }
    $argList = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', ('"' + $PSCommandPath + '"'), '-Elevated',
                 '-ToolchainRoot', ('"' + $ToolchainRoot + '"'))
    if ($PairName -ne '') { $argList += @('-PairName', ('"' + $PairName + '"')) }
    if ($Side0Com -ne '') { $argList += @('-Side0Com', ('"' + $Side0Com + '"')) }
    if ($Side1Com -ne '') { $argList += @('-Side1Com', ('"' + $Side1Com + '"')) }
    if ($LinkRetryMs -ge 0) { $argList += @('-LinkRetryMs', "$LinkRetryMs") }
    Write-Host "Requesting administrator elevation (UAC prompt)..."
    try {
        $proc = Start-Process -FilePath 'powershell.exe' -Verb RunAs -ArgumentList $argList -Wait -PassThru
    }
    catch {
        Write-Host "Elevation was cancelled or failed: $($_.Exception.Message)"
        exit 1
    }
    if (Test-Path $logPath) { Get-Content $logPath }
    exit $proc.ExitCode
}

$logPath = Join-Path $buildDir 'configure.log'
Start-Transcript -Path $logPath -Force | Out-Null

try {
    $devcon = Join-Path $ToolchainRoot 'Windows Kits\10\Tools\10.0.26100.0\x64\devcon.exe'
    $instances = Get-VSerialInstances
    if ($instances.Count -lt 2) {
        throw "Need two installed devices, found $($instances.Count). Run scripts\install-pair.ps1 first."
    }
    if ($instances.Count -gt 2) {
        Write-Host "WARNING: found $($instances.Count) instances; using the first two."
        $instances = @($instances[0], $instances[1])
    }

    $side0 = $null
    $side1 = $null

    if ($Side0Com -ne '' -or $Side1Com -ne '') {
        if ($Side0Com -eq '' -or $Side1Com -eq '') {
            throw "Specify both -Side0Com and -Side1Com together."
        }
        $want0 = Normalize-Com $Side0Com
        $want1 = Normalize-Com $Side1Com
        foreach ($inst in $instances) {
            if ($inst.ComPort -ieq $want0) { $side0 = $inst }
            if ($inst.ComPort -ieq $want1) { $side1 = $inst }
        }
        if ($null -eq $side0 -or $null -eq $side1) {
            Show-Instances
            throw "Could not match $want0 / $want1 to the installed instances."
        }
        if ($side0.InstanceId -eq $side1.InstanceId) {
            throw "Side0 and Side1 must be different instances."
        }
    }
    else {
        $s0 = @($instances | Where-Object { $_.PairSide -eq 0 })
        $s1 = @($instances | Where-Object { $_.PairSide -eq 1 })
        if ($s0.Count -eq 1 -and $s1.Count -eq 1) {
            $side0 = $s0[0]
            $side1 = $s1[0]
        }
        else {
            $side0 = $instances[0]
            $side1 = $instances[1]
        }
    }

    if ($PairName -eq '') {
        $PairName = $instances[0].PairName
        if (-not $PairName) { $PairName = 'cable0' }
    }

    Write-Host "Applying configuration: PairName='$PairName' Side0=$($side0.ComPort) ($($side0.InstanceId)) Side1=$($side1.ComPort) ($($side1.InstanceId))"

    foreach ($pair in @(@($side0, 0), @($side1, 1))) {
        $inst = $pair[0]
        $sideValue = $pair[1]
        $dpPath = $inst.DevParamsPath
        if (-not (Test-Path $dpPath)) { New-Item -Path $dpPath -Force | Out-Null }
        New-ItemProperty -Path $dpPath -Name 'PairName' -Value $PairName -PropertyType String -Force | Out-Null
        New-ItemProperty -Path $dpPath -Name 'PairSide' -Value $sideValue -PropertyType DWord -Force | Out-Null
        if ($LinkRetryMs -ge 0) {
            if ($LinkRetryMs -eq 0) {
                Remove-ItemProperty -Path $dpPath -Name 'LinkRetryMs' -ErrorAction SilentlyContinue
            }
            else {
                New-ItemProperty -Path $dpPath -Name 'LinkRetryMs' -Value $LinkRetryMs -PropertyType DWord -Force | Out-Null
            }
        }
    }

    foreach ($inst in @($side0, $side1)) {
        & $devcon restart "@$($inst.InstanceId)" 2>&1 | ForEach-Object { Write-Host $_ }
        if ($LASTEXITCODE -ne 0) {
            & pnputil.exe /restart-device "$($inst.InstanceId)" 2>&1 | ForEach-Object { Write-Host $_ }
        }
    }
    Start-Sleep -Seconds 2

    $updated = Get-VSerialInstances
    Write-Host ""
    Write-Host "Updated instances:"
    Show-Instances

    $lines = @("PairName=$PairName")
    $lines += "Side0Instance=$($side0.InstanceId)"
    $lines += "Side0Com=$($side0.ComPort)"
    $lines += "Side1Instance=$($side1.InstanceId)"
    $lines += "Side1Com=$($side1.ComPort)"
    Set-Content -Path (Join-Path $buildDir 'pair.txt') -Value $lines -Encoding ASCII

    Write-Host ""
    Write-Host "CONFIGURE_OK"
    $global:LASTEXITCODE = 0
}
catch {
    Write-Host "CONFIGURE_FAILED: $($_.Exception.Message)"
    $global:LASTEXITCODE = 1
}
finally {
    Stop-Transcript | Out-Null
}

exit $LASTEXITCODE
