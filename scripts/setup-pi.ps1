# One-shot setup of a freshly installed Pi 400 Windows 11 for the Rpi_Win work (run elevated).
# Usage: powershell -ExecutionPolicy Bypass -File setup-pi.ps1 [-Ref <commit>]
param([string]$Ref = 'main')
$ErrorActionPreference = 'Continue'
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
New-Item -ItemType Directory -Force C:\rpiwin, C:\rpiwin\fw | Out-Null
# 1) clock (the Pi has no RTC; certificates are rejected as "not yet valid" when it runs behind)
Set-Service w32time -StartupType Automatic; Start-Service w32time
w32tm /config /manualpeerlist:"time.cloudflare.com pool.ntp.org time.windows.com" /syncfromflags:manual /reliable:yes /update | Out-Null
w32tm /resync /force | Out-Null
# 2) Ethernet guard
Invoke-WebRequest -UseBasicParsing "https://raw.githubusercontent.com/xpcpp/Rpi_Win/$Ref/scripts/ethguard.ps1" -OutFile C:\rpiwin\ethguard.ps1 -TimeoutSec 60
$act = New-ScheduledTaskAction -Execute 'powershell.exe' -Argument '-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File C:\rpiwin\ethguard.ps1'
$set = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -StartWhenAvailable -RestartCount 999 -RestartInterval (New-TimeSpan -Minutes 1) -ExecutionTimeLimit ([TimeSpan]::Zero)
Register-ScheduledTask -TaskName 'rpiwin-ethguard' -Action $act -Trigger (New-ScheduledTaskTrigger -AtStartup) -Settings $set -Principal (New-ScheduledTaskPrincipal -UserId 'SYSTEM' -LogonType ServiceAccount -RunLevel Highest) -Force | Out-Null
Start-ScheduledTask -TaskName 'rpiwin-ethguard'
# 3) WiFi firmware (RAM-loaded by the probe driver)
$base = 'https://raw.githubusercontent.com/RPi-Distro/firmware-nonfree/trixie/debian/added-firmware/brcm/'
foreach ($n in 'brcmfmac43456-sdio.bin', 'brcmfmac43456-sdio.txt', 'brcmfmac43456-sdio.clm_blob') {
  if (-not (Test-Path "C:\rpiwin\fw\$n")) { Invoke-WebRequest -UseBasicParsing "$base$n" -OutFile "C:\rpiwin\fw\$n" -TimeoutSec 120 }
  "{0} {1} bytes" -f $n, (Get-Item "C:\rpiwin\fw\$n").Length
}
# 4) CI driver package: trust the throw-away signing cert, install sdhc + sdioprobe
$dir = 'C:\rpiwin\pkg'; Remove-Item $dir -Recurse -Force -ErrorAction SilentlyContinue; New-Item -ItemType Directory $dir | Out-Null
Invoke-WebRequest -UseBasicParsing 'https://github.com/xpcpp/Rpi_Win/releases/download/ci-latest/bcm2836sdhc-arm64.zip' -OutFile "$dir\pkg.zip" -TimeoutSec 120
Expand-Archive "$dir\pkg.zip" "$dir\x" -Force
$cer = Get-ChildItem "$dir\x" -Recurse -Filter *.cer | Select-Object -First 1
Import-Certificate $cer.FullName -CertStoreLocation Cert:\LocalMachine\Root | Out-Null
Import-Certificate $cer.FullName -CertStoreLocation Cert:\LocalMachine\TrustedPublisher | Out-Null
pnputil /add-driver "$dir\x\sdhc\bcm2836sdhc.inf" /install | Out-String
pnputil /add-driver "$dir\x\sdiofn\sdioprobe.inf" /install | Out-String
