param(
    [string]$CertPath = '',
    [string]$ToolchainRoot = 'C:\Users\kawai\tools\BuildTools',
    [switch]$Elevated
)

# Uninstalls the virtual null-modem driver pair: removes both device
# instances, removes the driver package (best effort) and removes the
# self-signed certificate from LocalMachine Root / TrustedPublisher.

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$buildDir = Join-Path $root 'build'
$logPath = Join-Path $buildDir 'uninstall.log'

if ($CertPath -eq '') { $CertPath = Join-Path $buildDir 'certs\VirtualSerial2Dev.cer' }

$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator)

if (-not $isAdmin -and -not $Elevated) {
    New-Item -ItemType Directory -Force -Path $buildDir | Out-Null
    if (Test-Path $logPath) { Remove-Item $logPath -Force -ErrorAction SilentlyContinue }
    $argList = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', ('"' + $PSCommandPath + '"'), '-Elevated',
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
    if (Test-Path $logPath) { Get-Content $logPath }
    exit $proc.ExitCode
}

Start-Transcript -Path $logPath -Force | Out-Null

try {
    Write-Host "=== Virtual Serial Null-Modem uninstall ==="
    $devcon = Join-Path $ToolchainRoot 'Windows Kits\10\Tools\10.0.26100.0\x64\devcon.exe'

    $ids = @()
    foreach ($rootKey in @('HKLM:\SYSTEM\CurrentControlSet\Enum\ROOT\PORTS',
                           'HKLM:\SYSTEM\CurrentControlSet\Enum\UMDF\VirtualSerial2um')) {
        if (-not (Test-Path $rootKey)) { continue }
        Get-ChildItem $rootKey -ErrorAction SilentlyContinue | ForEach-Object {
            $props = Get-ItemProperty -Path $_.PSPath -ErrorAction SilentlyContinue
            if (@($props.HardwareID) -contains 'UMDF\VirtualSerial2um') {
                $ids += ($_.Name -replace '^HKEY_LOCAL_MACHINE\\SYSTEM\\CurrentControlSet\\Enum\\', '')
            }
        }
    }

    if ($ids.Count -eq 0) {
        Write-Host "No UMDF\VirtualSerial2um devices found."
    }
    foreach ($id in $ids) {
        Write-Host "Removing device $id ..."
        & pnputil.exe /remove-device "$id" 2>&1 | ForEach-Object { Write-Host $_ }
        if ($LASTEXITCODE -ne 0 -and (Test-Path $devcon)) {
            & $devcon remove "@$id" 2>&1 | ForEach-Object { Write-Host $_ }
        }
    }

    #
    # Best effort: delete the driver package from the DriverStore.
    #
    try {
        $enum = & pnputil.exe /enum-drivers 2>&1
        $blocks = ($enum -join "`n") -split "`r?`n`r?`n"
        foreach ($block in $blocks) {
            if ($block -match 'VirtualSerial2 Project' -and $block -match 'Published Name\s*:\s*(\S+)') {
                $published = $Matches[1]
                Write-Host "Deleting driver package $published ..."
                & pnputil.exe /delete-driver $published /uninstall /force 2>&1 | ForEach-Object { Write-Host $_ }
            }
        }
    } catch {
        Write-Host "DriverStore cleanup skipped: $($_.Exception.Message)"
    }

    #
    # Remove the certificate from the machine stores.
    #
    if (Test-Path $CertPath) {
        $cert = New-Object System.Security.Cryptography.X509Certificates.X509Certificate2($CertPath)
        $thumb = $cert.Thumbprint
        Write-Host "Removing certificate $thumb from LocalMachine stores..."
        foreach ($store in @('Root', 'TrustedPublisher')) {
            $path = "Cert:\LocalMachine\$store\$thumb"
            if (Test-Path $path) {
                Remove-Item $path -Force
                Write-Host "  removed from $store"
            }
        }
    }
    else {
        Write-Host "Certificate file not found ($CertPath); skipping cert cleanup."
    }

    if (Test-Path (Join-Path $buildDir 'pair.txt')) {
        Remove-Item (Join-Path $buildDir 'pair.txt') -Force -ErrorAction SilentlyContinue
    }

    Write-Host "UNINSTALL_OK"
    $global:LASTEXITCODE = 0
}
catch {
    Write-Host "UNINSTALL_FAILED: $($_.Exception.Message)"
    $global:LASTEXITCODE = 1
}
finally {
    Stop-Transcript | Out-Null
}

exit $LASTEXITCODE
