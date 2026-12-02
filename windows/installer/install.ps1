<#
.SYNOPSIS
  Installs the LibrePods L2CAP bridge driver and registers its Bluetooth
  service. Run from the extracted LibrePods-Windows folder in an elevated
  PowerShell:  powershell -ExecutionPolicy Bypass -File .\install.ps1

  The driver is test-signed. Windows loads test-signed drivers only with
  test signing enabled (Secure Boot must be off). The script offers to turn
  it on; a reboot is needed afterwards, then run the script again.
#>
[CmdletBinding()]
param(
    [switch]$SkipTestSigningCheck
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $MyInvocation.MyCommand.Path

function Assert-Admin {
    $id = [Security.Principal.WindowsIdentity]::GetCurrent()
    if (-not (New-Object Security.Principal.WindowsPrincipal $id).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
        throw 'Run this script in an elevated (Administrator) PowerShell.'
    }
}

function Test-TestSigning {
    $out = (bcdedit /enum '{current}') -join "`n"
    return $out -match '(?im)^testsigning\s+Yes'
}

Assert-Admin

$driverDir = Join-Path $root 'driver'
$inf = Join-Path $driverDir 'lpl2cap.inf'
$cer = Join-Path $driverDir 'librepods-test.cer'
$lpsetup = Join-Path $root 'lpsetup.exe'
foreach ($f in @($inf, $cer, $lpsetup)) {
    if (-not (Test-Path $f)) { throw "Missing $f - run the script from the extracted package." }
}

if (-not $SkipTestSigningCheck -and -not (Test-TestSigning)) {
    Write-Host ''
    Write-Host 'Test signing is OFF. The LibrePods driver is test-signed and will not load without it.' -ForegroundColor Yellow
    Write-Host 'Turning it on needs Secure Boot disabled in UEFI and shows a "Test Mode" watermark.'
    $answer = Read-Host 'Enable test signing now? (y/N)'
    if ($answer -match '^[yY]') {
        bcdedit /set testsigning on | Out-Host
        if ($LASTEXITCODE -ne 0) { throw 'bcdedit failed. Is Secure Boot disabled?' }
        Write-Host 'Done. Reboot, then run install.ps1 again.' -ForegroundColor Green
    }
    else {
        Write-Host 'Aborted.'
    }
    exit 1
}

Write-Host '==> Trusting the LibrePods test certificate'
Import-Certificate -FilePath $cer -CertStoreLocation Cert:\LocalMachine\Root | Out-Null
Import-Certificate -FilePath $cer -CertStoreLocation Cert:\LocalMachine\TrustedPublisher | Out-Null

Write-Host '==> Installing the driver package'
pnputil /add-driver $inf /install | Out-Host
if ($LASTEXITCODE -ne 0 -and $LASTEXITCODE -ne 3010) { throw "pnputil failed ($LASTEXITCODE)" }

Write-Host '==> Registering the LibrePods Bluetooth service'
& $lpsetup install
if ($LASTEXITCODE -ne 0) { throw 'lpsetup install failed. Is Bluetooth turned on?' }

# BTHENUM creates the device node asynchronously.
$ok = $false
for ($i = 0; $i -lt 10 -and -not $ok; $i++) {
    Start-Sleep -Seconds 1
    & $lpsetup status | Out-Null
    $ok = ($LASTEXITCODE -eq 0)
}
& $lpsetup status | Out-Host

$exe = Join-Path $root 'librepods.exe'
if (Test-Path $exe) {
    Write-Host '==> Creating Start menu shortcut'
    $lnk = Join-Path ([Environment]::GetFolderPath('CommonPrograms')) 'LibrePods.lnk'
    $shell = New-Object -ComObject WScript.Shell
    $s = $shell.CreateShortcut($lnk)
    $s.TargetPath = $exe
    $s.WorkingDirectory = $root
    $s.Save()
}

if ($ok) {
    Write-Host 'LibrePods driver installed. Pair your AirPods in Windows settings and start LibrePods.' -ForegroundColor Green
} else {
    Write-Host 'The driver package is installed but the bridge device did not appear yet.' -ForegroundColor Yellow
    Write-Host 'Check Device Manager > Bluetooth > "LibrePods L2CAP Bridge", or toggle Bluetooth off and on.'
}
