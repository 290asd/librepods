<#
.SYNOPSIS
  Removes the LibrePods Bluetooth service, the L2CAP bridge driver and the
  test certificate. Test signing is left as is; turn it off with
  "bcdedit /set testsigning off" if nothing else needs it.
#>
$ErrorActionPreference = 'Continue'
$root = Split-Path -Parent $MyInvocation.MyCommand.Path

$lpsetup = Join-Path $root 'lpsetup.exe'
if (Test-Path $lpsetup) { & $lpsetup uninstall }

# Published oemNN.inf names of the lpl2cap package (locale-independent lookup)
Get-WindowsDriver -Online |
    Where-Object { $_.OriginalFileName -like '*\lpl2cap.inf' } |
    ForEach-Object {
        Write-Host "==> Removing $($_.Driver)"
        pnputil /delete-driver $_.Driver /uninstall /force | Out-Host
    }

Get-ChildItem Cert:\LocalMachine\Root, Cert:\LocalMachine\TrustedPublisher |
    Where-Object { $_.Subject -eq 'CN=LibrePods Test Signing' } |
    Remove-Item

$lnk = Join-Path ([Environment]::GetFolderPath('CommonPrograms')) 'LibrePods.lnk'
if (Test-Path $lnk) { Remove-Item $lnk }

Write-Host 'LibrePods driver removed.'
