#Requires -RunAsAdministrator
<#
.SYNOPSIS
  Windows Firewall rules for my-airplay-receiver.

.DESCRIPTION
  1. Program rule (Private + Public): the receiver executable may accept inbound traffic.
     Public is included because a direct cable link (Thunderbolt / USB-C Ethernet) is an
     "unidentified network" and Windows files it under Public. On Public the rule only accepts
     peers on the local subnet (link-local 169.254.x.x included).
  2. Port rules (Private only): TCP 7000, 7100 / UDP 5353, 6000-6002, 7010-7011.
  3. -SetThunderboltPrivate: moves Thunderbolt/USB4 network adapters to the Private category.
     Windows can reset an unidentified network to Public after a re-plug, so the app only warns.
  4. -Remove: deletes only the rules in the "my-airplay-receiver" group.

.EXAMPLE
  .\tools\firewall.ps1 -ExePath .\build\msvc-debug\my-airplay-receiver.exe
  .\tools\firewall.ps1 -SetThunderboltPrivate
  .\tools\firewall.ps1 -Remove
#>
param(
  [string]$ExePath,
  [switch]$SetThunderboltPrivate,
  [switch]$Remove
)
$ErrorActionPreference = 'Stop'
$group = 'my-airplay-receiver'

if ($Remove) {
  Get-NetFirewallRule -Group $group -ErrorAction SilentlyContinue | Remove-NetFirewallRule
  Write-Host "Removed rules in group '$group'."
  return
}

if ($ExePath) {
  $exe = (Resolve-Path $ExePath).Path
  Get-NetFirewallRule -Group $group -ErrorAction SilentlyContinue |
    Where-Object DisplayName -like 'my-airplay-receiver app*' | Remove-NetFirewallRule
  New-NetFirewallRule -Group $group -DisplayName 'my-airplay-receiver app (Private)' `
    -Direction Inbound -Action Allow -Program $exe -Profile Private | Out-Null
  New-NetFirewallRule -Group $group -DisplayName 'my-airplay-receiver app (Public, local subnet only)' `
    -Direction Inbound -Action Allow -Program $exe -Profile Public -RemoteAddress LocalSubnet | Out-Null
  Write-Host "Program rules added for $exe"
}

$ports = @(
  @{ Name = 'AirPlay control/mirror TCP'; Protocol = 'TCP'; Port = @('7000', '7100') },
  @{ Name = 'mDNS UDP';                   Protocol = 'UDP'; Port = @('5353') },
  @{ Name = 'AirPlay audio/timing UDP';   Protocol = 'UDP'; Port = @('6000-6002', '7010-7011') }
)
foreach ($p in $ports) {
  $display = "my-airplay-receiver $($p.Name) (Private)"
  Get-NetFirewallRule -DisplayName $display -ErrorAction SilentlyContinue | Remove-NetFirewallRule
  New-NetFirewallRule -Group $group -DisplayName $display -Direction Inbound -Action Allow `
    -Protocol $p.Protocol -LocalPort $p.Port -Profile Private | Out-Null
}
Write-Host 'Port rules (Private) added.'

if ($SetThunderboltPrivate) {
  $tb = Get-NetAdapter | Where-Object { $_.InterfaceDescription -match 'Thunderbolt|USB4' -or $_.Name -match 'Thunderbolt' }
  if (-not $tb) {
    Write-Warning 'No Thunderbolt/USB4 network adapter found. Plug the cable and try again.'
  }
  foreach ($a in $tb) {
    $conn = Get-NetConnectionProfile -InterfaceIndex $a.ifIndex -ErrorAction SilentlyContinue
    if ($conn) {
      Set-NetConnectionProfile -InterfaceIndex $a.ifIndex -NetworkCategory Private
      Write-Host "Set '$($a.Name)' to Private."
    } else {
      Write-Warning "'$($a.Name)' has no connection profile yet (no link?)."
    }
  }
}

Get-NetFirewallRule -Group $group | Format-Table DisplayName, Profile, Enabled -AutoSize
