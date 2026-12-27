# rpiwin ethguard v1 - keeps Ethernet on a real IPv4 address and verifies internet reachability. Never disables the adapter.
# Installed as scheduled task "rpiwin-ethguard" (SYSTEM, at startup) by scripts/setup-pi.ps1.
$ErrorActionPreference = 'SilentlyContinue'
$alias = 'Ethernet'
$dir = 'C:\rpiwin'
$log = "$dir\ethguard.log"; $stateFile = "$dir\ethguard-state.json"; $goodFile = "$dir\ethguard-lastgood.json"
function L($m) { try { if ((Test-Path $log) -and (Get-Item $log).Length -gt 400KB) { Move-Item $log "$log.old" -Force }; Add-Content $log ("{0} {1}" -f (Get-Date -Format 's'), $m) } catch {} }
function Get-Cfg { Get-NetIPConfiguration -InterfaceAlias $alias -ErrorAction SilentlyContinue }
function Get-RealV4 { Get-NetIPAddress -InterfaceAlias $alias -AddressFamily IPv4 -ErrorAction SilentlyContinue | Where-Object { $_.IPAddress -notlike '169.254.*' } | Select-Object -First 1 }
function Test-Inet {
  $r = [ordered]@{ gw = $false; ping = $false; dns = $false; https = $false }
  $gw = (Get-Cfg).IPv4DefaultGateway.NextHop
  if ($gw) { $r.gw = [bool](Test-Connection -ComputerName $gw -Count 1 -Quiet) }
  $r.ping = [bool](Test-Connection -ComputerName 1.1.1.1 -Count 1 -Quiet)
  try { $null = [System.Net.Dns]::GetHostAddresses('github.com'); $r.dns = $true } catch {}
  try { $q = [Net.HttpWebRequest]::Create('https://github.com'); $q.Method = 'HEAD'; $q.Timeout = 6000; $p = $q.GetResponse(); $r.https = ($p.StatusCode -eq 200); $p.Close() } catch {}
  $r
}
function Save-State($mode, $detail) {
  try { @{ time = (Get-Date -Format 's'); mode = $mode; detail = $detail; ip = (Get-RealV4).IPAddress; gw = (Get-Cfg).IPv4DefaultGateway.NextHop; inet = $script:inet } | ConvertTo-Json -Compress | Set-Content $stateFile } catch {}
}
function Apply-Static($g) {
  L "static fallback: $($g.ip)/$($g.prefix) gw $($g.gw)"
  Set-NetIPInterface -InterfaceAlias $alias -Dhcp Disabled
  Get-NetIPAddress -InterfaceAlias $alias -AddressFamily IPv4 | Remove-NetIPAddress -Confirm:$false
  Get-NetRoute -InterfaceAlias $alias -DestinationPrefix '0.0.0.0/0' | Remove-NetRoute -Confirm:$false
  New-NetIPAddress -InterfaceAlias $alias -IPAddress $g.ip -PrefixLength $g.prefix -DefaultGateway $g.gw | Out-Null
  Set-DnsClientServerAddress -InterfaceAlias $alias -ServerAddresses $g.dns
  Start-Sleep 3
  # ICS gateways often drop ping, so also accept a working internet path
  ([bool](Test-Connection -ComputerName $g.gw -Count 2 -Quiet) -or [bool](Test-Connection -ComputerName 1.1.1.1 -Count 2 -Quiet))
}
function Back-To-Dhcp($g) {
  L 'trying to go back to DHCP'
  Set-NetIPInterface -InterfaceAlias $alias -Dhcp Enabled
  Get-NetIPAddress -InterfaceAlias $alias -AddressFamily IPv4 | Where-Object { $_.PrefixOrigin -eq 'Manual' } | Remove-NetIPAddress -Confirm:$false
  Get-NetRoute -InterfaceAlias $alias -DestinationPrefix '0.0.0.0/0' | Remove-NetRoute -Confirm:$false
  Set-DnsClientServerAddress -InterfaceAlias $alias -ResetServerAddresses
  & ipconfig /renew $alias | Out-Null
  for ($i = 0; $i -lt 12; $i++) { Start-Sleep 1; $a = Get-RealV4; if ($a -and $a.PrefixOrigin -eq 'Dhcp' -and (Get-Cfg).IPv4DefaultGateway) { return $true } }
  return $false
}

L 'ethguard started'
$mode = 'dhcp'; $apipaSince = $null; $lastRenew = [datetime]::MinValue; $staticSince = $null; $staticRetryAfter = [datetime]::MinValue
$lastInet = [datetime]::MinValue; $script:inet = $null; $lastInetOk = $null
while ($true) {
  try {
    $ad = Get-NetAdapter -Name $alias -ErrorAction SilentlyContinue
    if (-not $ad -or $ad.Status -ne 'Up') { if ($apipaSince) { L 'link down'; $apipaSince = $null }; Save-State 'link-down' ''; Start-Sleep 3; continue }
    $v4 = Get-RealV4; $gwNow = (Get-Cfg).IPv4DefaultGateway
    if ($v4 -and $gwNow) {
      if ($apipaSince) { L ("recovered after {0}s (mode={1}, ip={2})" -f [int]((Get-Date) - $apipaSince).TotalSeconds, $mode, $v4.IPAddress); $apipaSince = $null }
      if ($v4.PrefixOrigin -eq 'Dhcp') {
        $g = @{ ip = $v4.IPAddress; prefix = $v4.PrefixLength; gw = $gwNow.NextHop; dns = @((Get-DnsClientServerAddress -InterfaceAlias $alias -AddressFamily IPv4).ServerAddresses) }
        if ($g.dns.Count -eq 0) { $g.dns = @('1.1.1.1', '1.0.0.1') }
        $old = if (Test-Path $goodFile) { Get-Content $goodFile -Raw } else { '' }
        $new = $g | ConvertTo-Json -Compress
        if ($old.Trim() -ne $new) { Set-Content $goodFile $new }
        if ($mode -eq 'static') { $mode = 'dhcp'; L 'DHCP is active again' }
      }
      if ($mode -eq 'static' -and ((Get-Date) - $staticSince).TotalSeconds -gt 180) {
        $g = Get-Content $goodFile -Raw | ConvertFrom-Json
        if (Back-To-Dhcp $g) { $mode = 'dhcp'; L 'back on DHCP' } else { L 'DHCP still unavailable, keeping static'; [void](Apply-Static $g); $staticSince = Get-Date }
      }
      if (((Get-Date) - $lastInet).TotalSeconds -ge 30) {
        $lastInet = Get-Date; $script:inet = Test-Inet
        $ok = ($script:inet.ping -and $script:inet.dns -and $script:inet.https)
        if ($lastInetOk -ne $ok) { L ("internet {0}: gw={1} ping={2} dns={3} https={4}" -f $(if ($ok) { 'OK' } else { 'PROBLEM' }), $script:inet.gw, $script:inet.ping, $script:inet.dns, $script:inet.https); $lastInetOk = $ok }
        if (-not $ok) {
          if ($script:inet.ping -and -not $script:inet.dns) { L 'fix: DNS -> 1.1.1.1,8.8.8.8'; Set-DnsClientServerAddress -InterfaceAlias $alias -ServerAddresses @('1.1.1.1', '8.8.8.8'); Clear-DnsClientCache }
          elseif (-not $script:inet.gw) { L 'fix: gateway unreachable -> flush ARP + renew'; & arp -d * | Out-Null; & ipconfig /renew $alias | Out-Null }
        }
      }
      Save-State $mode $(if ($lastInetOk) { 'internet-ok' } else { 'internet-problem' })
    } else {
      if (-not $apipaSince) { $apipaSince = Get-Date; $lastRenew = [datetime]::MinValue; L ("no valid IPv4/gateway on {0} (mode={1})" -f $alias, $mode) }
      $age = ((Get-Date) - $apipaSince).TotalSeconds
      if ($age -ge 3 -and ((Get-Date) - $lastRenew).TotalSeconds -ge 8) { & ipconfig /renew $alias | Out-Null; $lastRenew = Get-Date }
      if ($age -ge 90 -and $mode -ne 'static' -and (Get-Date) -gt $staticRetryAfter -and (Test-Path $goodFile)) {
        $g = Get-Content $goodFile -Raw | ConvertFrom-Json
        if (Apply-Static $g) { $mode = 'static'; $staticSince = Get-Date; L 'static fallback is working' }
        else { L 'static fallback: gateway not answering, back to DHCP'; [void](Back-To-Dhcp $g); $staticRetryAfter = (Get-Date).AddSeconds(120) }
      }
      Save-State 'no-ip' ("age={0}s" -f [int]$age)
    }
  } catch { L "loop error: $_" }
  Start-Sleep 3
}
